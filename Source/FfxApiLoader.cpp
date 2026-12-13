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

#include "FfxApiLoader.h"

#include <cstdlib>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace qray
{
namespace FidelityFX
{

namespace
{

std::string JoinPath(const std::string &directory, const char *fileName)
{
    return (std::filesystem::path(directory) / fileName).string();
}

#ifdef _WIN32
std::string ExecutableDirectory()
{
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer))
    {
        return {};
    }
    return std::filesystem::path(buffer).parent_path().string();
}

std::string ModuleDirectory()
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module))
    {
        return {};
    }
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer))
    {
        return {};
    }
    return std::filesystem::path(buffer).parent_path().string();
}

void *OpenLibrary(const std::string &path, std::string &error)
{
    // LOAD_WITH_ALTERED_SEARCH_PATH makes the AMD loader find its effect DLLs next to itself
    // even when it is not in the executable directory.
    const std::wstring widePath = std::filesystem::path(path).wstring();
    const bool absolute = std::filesystem::path(path).is_absolute();
    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr, absolute ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
    if (module == nullptr)
    {
        error = "LoadLibraryEx error " + std::to_string(GetLastError());
    }
    return reinterpret_cast<void *>(module);
}

void *FindSymbol(void *library, const char *name)
{
    return reinterpret_cast<void *>(GetProcAddress(reinterpret_cast<HMODULE>(library), name));
}

void CloseLibrary(void *library)
{
    FreeLibrary(reinterpret_cast<HMODULE>(library));
}
#else
std::string ExecutableDirectory()
{
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : exe.parent_path().string();
}

std::string ModuleDirectory()
{
    Dl_info info = {};
    if (dladdr(reinterpret_cast<const void *>(&ModuleDirectory), &info) == 0 || info.dli_fname == nullptr)
    {
        return {};
    }
    std::error_code ec;
    const std::filesystem::path module = std::filesystem::weakly_canonical(info.dli_fname, ec);
    return ec ? std::filesystem::path(info.dli_fname).parent_path().string() : module.parent_path().string();
}

void *OpenLibrary(const std::string &path, std::string &error)
{
    // RTLD_LOCAL keeps the provider's own symbols (Vulkan helpers, std) out of the host's namespace.
    void *library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr)
    {
        const char *message = dlerror();
        error = message != nullptr ? message : "dlopen failed";
    }
    return library;
}

void *FindSymbol(void *library, const char *name)
{
    return dlsym(library, name);
}

void CloseLibrary(void *library)
{
    dlclose(library);
}
#endif

bool ResolveFunctions(void *library, FfxApiFunctions &out)
{
    out.createContext = reinterpret_cast<PfnFfxCreateContext>(FindSymbol(library, "ffxCreateContext"));
    out.destroyContext = reinterpret_cast<PfnFfxDestroyContext>(FindSymbol(library, "ffxDestroyContext"));
    out.configure = reinterpret_cast<PfnFfxConfigure>(FindSymbol(library, "ffxConfigure"));
    out.query = reinterpret_cast<PfnFfxQuery>(FindSymbol(library, "ffxQuery"));
    out.dispatch = reinterpret_cast<PfnFfxDispatch>(FindSymbol(library, "ffxDispatch"));
    return out.IsComplete();
}

void AppendDirectoryCandidates(std::vector<FfxLibraryCandidate> &out, const std::string &directory,
                               FfxLibraryOrigin origin, bool windows)
{
    if (directory.empty())
    {
        return;
    }

    // The signed AMD loader comes first: when the FSR 4 / FG 4 add-on pack is installed it routes
    // to the newest providers (and to driver-delivered updates). The monolithic open-source
    // provider (FSR 3.1 / FG 3.1 built from the MIT sources) is the fallback.
    out.push_back({ JoinPath(directory, FfxApiLoader::GetSignedLoaderFileName(windows)), origin, true });
    out.push_back({ JoinPath(directory, FfxApiLoader::GetMonolithicFileName(windows)), origin, false });
}

void AppendDirectoryWithFfxSubdir(std::vector<FfxLibraryCandidate> &out, const std::string &directory,
                                  FfxLibraryOrigin origin, bool windows)
{
    if (directory.empty())
    {
        return;
    }

    const std::string ffxSubdir = JoinPath(directory, "ffx");
    const char *signedName = FfxApiLoader::GetSignedLoaderFileName(windows);
    const char *monolithicName = FfxApiLoader::GetMonolithicFileName(windows);

    // Check the signed AMD loader in both the base directory and `ffx/` before any bundled
    // monolithic open-source provider, so dropping the FSR 4 / FG 4 add-on into `ffx/`
    // overrides a bundled `amd_fidelityfx_vk.dll` placed next to the executable.
    out.push_back({ JoinPath(directory, signedName), origin, true });
    out.push_back({ JoinPath(ffxSubdir, signedName), origin, true });
    out.push_back({ JoinPath(directory, monolithicName), origin, false });
    out.push_back({ JoinPath(ffxSubdir, monolithicName), origin, false });
}

}

const char *FfxApiLoader::GetSignedLoaderFileName(bool windows)
{
    return windows ? "amd_fidelityfx_loader_vk.dll" : "libamd_fidelityfx_loader_vk.so";
}

const char *FfxApiLoader::GetMonolithicFileName(bool windows)
{
    return windows ? "amd_fidelityfx_vk.dll" : "libamd_fidelityfx_vk.so";
}

std::vector<FfxLibraryCandidate> FfxApiLoader::BuildCandidates(const FfxLibrarySearchInputs &inputs)
{
    std::vector<FfxLibraryCandidate> candidates;

    AppendDirectoryCandidates(candidates, inputs.environmentDirectory, FfxLibraryOrigin::EnvironmentOverride,
                              inputs.windows);

    AppendDirectoryWithFfxSubdir(candidates, inputs.executableDirectory, FfxLibraryOrigin::ExecutableDirectory,
                                 inputs.windows);

    if (!inputs.moduleDirectory.empty() && inputs.moduleDirectory != inputs.executableDirectory)
    {
        AppendDirectoryWithFfxSubdir(candidates, inputs.moduleDirectory, FfxLibraryOrigin::ModuleDirectory,
                                     inputs.windows);
    }

    candidates.push_back({ GetSignedLoaderFileName(inputs.windows), FfxLibraryOrigin::SystemSearch, true });
    candidates.push_back({ GetMonolithicFileName(inputs.windows), FfxLibraryOrigin::SystemSearch, false });

    // Drop exact duplicates (e.g. QRAY_FFX_DIR pointing at the executable directory).
    std::vector<FfxLibraryCandidate> unique;
    for (const FfxLibraryCandidate &candidate : candidates)
    {
        bool seen = false;
        for (const FfxLibraryCandidate &kept : unique)
        {
            seen = seen || kept.path == candidate.path;
        }
        if (!seen)
        {
            unique.push_back(candidate);
        }
    }
    return unique;
}

FfxApiLoader::FfxApiLoader()
{
    FfxLibrarySearchInputs inputs;
#ifdef _WIN32
    inputs.windows = true;
#endif
    if (const char *env = std::getenv("QRAY_FFX_DIR"); env != nullptr)
    {
        inputs.environmentDirectory = env;
    }
    inputs.executableDirectory = ExecutableDirectory();
    inputs.moduleDirectory = ModuleDirectory();

    for (const FfxLibraryCandidate &candidate : BuildCandidates(inputs))
    {
        const bool isBareName = candidate.origin == FfxLibraryOrigin::SystemSearch;
        if (!isBareName)
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(candidate.path, ec))
            {
                continue;
            }
        }

        std::string error;
        void *library = OpenLibrary(candidate.path, error);
        if (library == nullptr)
        {
            if (!isBareName)
            {
                searchLog.push_back("FFX: failed to load " + candidate.path + ": " + error);
            }
            continue;
        }

        FfxApiFunctions resolved;
        if (!ResolveFunctions(library, resolved))
        {
            searchLog.push_back("FFX: " + candidate.path + " does not export the FFX API, skipped");
            CloseLibrary(library);
            continue;
        }

        functions = resolved;
        libraryHandle = library;
        libraryPath = candidate.path;
        isSignedLoader = candidate.isSignedLoader;
        searchLog.push_back(std::string("FFX: using ") + (isSignedLoader ? "AMD signed loader " : "provider ") +
                            candidate.path);
        return;
    }

    searchLog.push_back("FFX: no AMD FidelityFX library found next to the executable or the renderer; "
                        "FSR upscaling and frame generation are unavailable");
}

const FfxApiLoader &FfxApiLoader::Instance()
{
    // Default destructor keeps libraryHandle loaded until process exit so late static
    // destructors that destroy FFX contexts never call into an unloaded shared library.
    static const FfxApiLoader instance;
    return instance;
}

}
}
