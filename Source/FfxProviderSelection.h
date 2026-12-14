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

// Provider-version selection for the AMD FSR API, kept free of Vulkan and of the FFX headers so the
// policy can be unit-tested on its own. Version names are the strings providers report through
// ffxQueryDescGetVersions ("4.1.2", "3.1.6", "2.3.4", ...).

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace qray
{
namespace FidelityFX
{

struct FfxApiFunctions;

struct FfxProviderVersion
{
    uint64_t               id = 0;
    std::string            name;
    const FfxApiFunctions *api = nullptr;
};

struct FfxSemVer
{
    int major = -1;
    int minor = 0;
    int patch = 0;

    bool IsValid() const { return major >= 0; }

    bool operator<(const FfxSemVer &other) const
    {
        if (major != other.major) return major < other.major;
        if (minor != other.minor) return minor < other.minor;
        return patch < other.patch;
    }
};

inline FfxSemVer ParseFfxVersionName(const std::string &name)
{
    FfxSemVer v;
    const char *p = name.c_str();
    // Tolerate a non-numeric prefix such as "FSR " or "v".
    while (*p != '\0' && (*p < '0' || *p > '9'))
    {
        ++p;
    }
    if (*p == '\0')
    {
        return v;
    }

    char *end = nullptr;
    v.major = static_cast<int>(std::strtol(p, &end, 10));
    if (end != nullptr && *end == '.')
    {
        v.minor = static_cast<int>(std::strtol(end + 1, &end, 10));
        if (end != nullptr && *end == '.')
        {
            v.patch = static_cast<int>(std::strtol(end + 1, &end, 10));
        }
    }
    return v;
}

// The family of a provider: machine-learning based (FSR 4.x upscaler, FG 4.x) or the analytical
// FSR 3.x one. Switching between families always needs a new context: the providers do not share
// any internal history, resources or jitter sequence.
enum class FfxProviderFamily
{
    None,
    Analytical,      // 3.x
    MachineLearning, // 4.x and newer
};

inline FfxProviderFamily GetFfxProviderFamily(const std::string &name)
{
    const FfxSemVer v = ParseFfxVersionName(name);
    if (!v.IsValid())
    {
        return FfxProviderFamily::None;
    }
    if (v.major >= 4)
    {
        return FfxProviderFamily::MachineLearning;
    }
    return v.major == 3 ? FfxProviderFamily::Analytical : FfxProviderFamily::None;
}

// Returns the index of the newest provider of the requested family in `versions`, or -1.
// `preferMachineLearning`: pick the newest 4.x+ provider and fall back to the newest 3.x one when the
// hardware (or the installed binaries) offer no ML provider. Otherwise only 3.x is accepted.
inline int SelectFfxProvider(const std::vector<FfxProviderVersion> &versions, bool preferMachineLearning)
{
    int best = -1;
    FfxSemVer bestVersion;
    FfxProviderFamily bestFamily = FfxProviderFamily::None;

    for (size_t i = 0; i < versions.size(); ++i)
    {
        const FfxSemVer v = ParseFfxVersionName(versions[i].name);
        const FfxProviderFamily family = GetFfxProviderFamily(versions[i].name);
        if (family == FfxProviderFamily::None || versions[i].id == 0)
        {
            continue;
        }
        if (!preferMachineLearning && family != FfxProviderFamily::Analytical)
        {
            continue;
        }

        const bool betterFamily = preferMachineLearning && family == FfxProviderFamily::MachineLearning &&
                                  bestFamily != FfxProviderFamily::MachineLearning;
        const bool sameFamilyNewer = family == bestFamily && bestVersion < v;
        if (best < 0 || betterFamily || sameFamilyNewer)
        {
            best = static_cast<int>(i);
            bestVersion = v;
            bestFamily = family;
        }
    }
    return best;
}

// Returns true if `versions` contains at least one machine-learning (4.x+) provider.
inline bool HasFfxMlProvider(const std::vector<FfxProviderVersion> &versions)
{
    for (const FfxProviderVersion &v : versions)
    {
        if (v.id != 0 && GetFfxProviderFamily(v.name) == FfxProviderFamily::MachineLearning)
        {
            return true;
        }
    }
    return false;
}

// Index of the newest machine-learning (4.x+) provider, or -1 if none is available
// (no analytical 3.x fallback).
inline int SelectFfxMlProviderOnly(const std::vector<FfxProviderVersion> &versions)
{
    if (!HasFfxMlProvider(versions))
    {
        return -1;
    }
    return SelectFfxProvider(versions, true);
}

}
}
