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

bool DefaultFileExists(const std::string &path, void * /*user*/)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

void *DefaultOpenLibrary(const std::string &path, std::string &error, void * /*user*/)
{
    return OpenLibrary(path, error);
}

bool DefaultResolveFunctions(void *library, FfxApiFunctions &out, void * /*user*/)
{
    return ResolveFunctions(library, out);
}

void DefaultCloseLibrary(void *library, void * /*user*/)
{
    CloseLibrary(library);
}

FfxLibraryOpenCallbacks DefaultLibraryCallbacks()
{
    FfxLibraryOpenCallbacks cb;
    cb.fileExists = &DefaultFileExists;
    cb.openLibrary = &DefaultOpenLibrary;
    cb.resolveFunctions = &DefaultResolveFunctions;
    cb.closeLibrary = &DefaultCloseLibrary;
    return cb;
}

FfxLibraryOpenCallbacks ResolveCallbacks(const FfxLibraryOpenCallbacks *pCallbacks)
{
    FfxLibraryOpenCallbacks cb = DefaultLibraryCallbacks();
    if (pCallbacks == nullptr)
    {
        return cb;
    }
    if (pCallbacks->fileExists != nullptr)
    {
        cb.fileExists = pCallbacks->fileExists;
    }
    if (pCallbacks->openLibrary != nullptr)
    {
        cb.openLibrary = pCallbacks->openLibrary;
    }
    if (pCallbacks->resolveFunctions != nullptr)
    {
        cb.resolveFunctions = pCallbacks->resolveFunctions;
    }
    if (pCallbacks->closeLibrary != nullptr)
    {
        cb.closeLibrary = pCallbacks->closeLibrary;
    }
    cb.user = pCallbacks->user;
    return cb;
}

void AppendDirectoryCandidates(std::vector<FfxLibraryCandidate> &out, const std::string &directory,
                               FfxLibraryOrigin origin, bool windows)
{
    if (directory.empty())
    {
        return;
    }

    // The signed AMD loader comes first: when the FSR 4 / FG 4 add-on pack is installed it routes
    // to the newest providers (and to driver-delivered updates). Standalone Linux ML upscalers
    // follow before the source-built monolithic open-source provider (FSR 3.1 / FG 3.1).
    out.push_back({ JoinPath(directory, FfxApiLoader::GetSignedLoaderFileName(windows)),
                    origin, true, FfxLibraryKind::SignedLoader });
    for (const char *upscalerName : FfxApiLoader::GetUpscalerProviderFileNames(windows))
    {
        out.push_back({ JoinPath(directory, upscalerName), origin, false, FfxLibraryKind::UpscalerProvider });
    }
    out.push_back({ JoinPath(directory, FfxApiLoader::GetMonolithicFileName(windows)),
                    origin, false, FfxLibraryKind::MonolithicProvider });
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
    const std::vector<const char *> upscalerNames = FfxApiLoader::GetUpscalerProviderFileNames(windows);

    // Check the signed AMD loader and Linux standalone ML upscaler in both the base directory and
    // `ffx/` before any bundled monolithic open-source provider, so dropping an FSR 4 provider into
    // `ffx/` takes priority over a bundled FSR 3.1 provider placed next to the executable.
    out.push_back({ JoinPath(directory, signedName), origin, true, FfxLibraryKind::SignedLoader });
    out.push_back({ JoinPath(ffxSubdir, signedName), origin, true, FfxLibraryKind::SignedLoader });
    for (const char *upscalerName : upscalerNames)
    {
        out.push_back({ JoinPath(directory, upscalerName), origin, false, FfxLibraryKind::UpscalerProvider });
    }
    for (const char *upscalerName : upscalerNames)
    {
        out.push_back({ JoinPath(ffxSubdir, upscalerName), origin, false, FfxLibraryKind::UpscalerProvider });
    }
    out.push_back({ JoinPath(directory, monolithicName), origin, false, FfxLibraryKind::MonolithicProvider });
    out.push_back({ JoinPath(ffxSubdir, monolithicName), origin, false, FfxLibraryKind::MonolithicProvider });
}

bool TryLoadCandidate(const FfxLibraryCandidate &candidate,
                      const FfxLibraryOpenCallbacks &callbacks,
                      void *existingHandle,
                      std::vector<std::string> &searchLog,
                      FfxLoadedLibrary &out)
{
    const bool isBareName = (candidate.origin == FfxLibraryOrigin::SystemSearch);
    if (!isBareName && !callbacks.fileExists(candidate.path, callbacks.user))
    {
        return false;
    }

    std::string error;
    void *library = callbacks.openLibrary(candidate.path, error, callbacks.user);
    if (library == nullptr)
    {
        if (!isBareName)
        {
            searchLog.push_back("FFX: failed to load " + candidate.path + ": " + error);
        }
        return false;
    }

    if (existingHandle != nullptr && library == existingHandle)
    {
        callbacks.closeLibrary(library, callbacks.user);
        return false;
    }

    FfxApiFunctions resolved;
    if (!callbacks.resolveFunctions(library, resolved, callbacks.user))
    {
        searchLog.push_back("FFX: " + candidate.path + " does not export the FFX API, skipped");
        callbacks.closeLibrary(library, callbacks.user);
        return false;
    }

    out.functions = resolved;
    out.path = candidate.path;
    out.isSignedLoader = candidate.isSignedLoader;
    out.kind = candidate.kind;
    out.handle = library;
    return true;
}

const char *DescribeLibraryRole(FfxLibraryKind kind, bool isSecondary)
{
    if (isSecondary)
    {
        return "fallback provider ";
    }
    switch (kind)
    {
        case FfxLibraryKind::SignedLoader:
            return "AMD signed loader ";
        case FfxLibraryKind::UpscalerProvider:
            return "upscaler provider ";
        case FfxLibraryKind::MonolithicProvider:
        default:
            return "provider ";
    }
}

void LogLoadedLibraries(const std::vector<FfxLoadedLibrary> &libraries, std::vector<std::string> &searchLog)
{
    if (libraries.empty())
    {
        searchLog.push_back("FFX: no AMD FidelityFX library found next to the executable or the renderer; "
                            "FSR upscaling and frame generation are unavailable");
        return;
    }

    for (size_t i = 0; i < libraries.size(); ++i)
    {
        const char *role = DescribeLibraryRole(libraries[i].kind, i > 0);
        searchLog.push_back(std::string("FFX: using ") + role + libraries[i].path);
    }
}

struct LoadedSlots
{
    FfxLoadedLibrary preferred;
    FfxLoadedLibrary monolithic;
    bool             hasPreferred = false;
    bool             hasMonolithic = false;

    void *ExistingHandle() const
    {
        if (hasPreferred)
        {
            return preferred.handle;
        }
        if (hasMonolithic)
        {
            return monolithic.handle;
        }
        return nullptr;
    }

    bool IsSlotFilled(FfxLibraryKind kind) const
    {
        return kind == FfxLibraryKind::MonolithicProvider ? hasMonolithic : hasPreferred;
    }

    void Store(FfxLoadedLibrary &&loaded)
    {
        if (loaded.kind == FfxLibraryKind::MonolithicProvider)
        {
            monolithic = std::move(loaded);
            hasMonolithic = true;
            return;
        }
        preferred = std::move(loaded);
        hasPreferred = true;
    }

    bool IsDone(bool allowSecondaryMonolithic) const
    {
        if (!allowSecondaryMonolithic)
        {
            return hasPreferred || hasMonolithic;
        }
        return hasPreferred && hasMonolithic;
    }

    void FlushTo(std::vector<FfxLoadedLibrary> &out)
    {
        if (hasPreferred)
        {
            out.push_back(std::move(preferred));
        }
        if (hasMonolithic)
        {
            out.push_back(std::move(monolithic));
        }
    }
};

void AppendLibraryVersions(const FfxApiFunctions &ffx,
                           uint64_t createDescType,
                           void *device,
                           std::vector<FfxProviderVersion> &out)
{
    ffxQueryDescGetVersions q = {};
    q.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = createDescType;
    q.device         = device;
    uint64_t count   = 0;
    q.outputCount    = &count;

    if (ffx.query(nullptr, &q.header) != FFX_API_RETURN_OK || count == 0)
    {
        return;
    }

    std::vector<uint64_t> ids(count);
    std::vector<const char *> names(count);
    q.versionIds   = ids.data();
    q.versionNames = names.data();

    if (ffx.query(nullptr, &q.header) != FFX_API_RETURN_OK)
    {
        return;
    }

    for (uint64_t i = 0; i < count; ++i)
    {
        out.push_back({ ids[i], names[i] != nullptr ? names[i] : "", &ffx });
    }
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

std::vector<const char *> FfxApiLoader::GetUpscalerProviderFileNames(bool windows)
{
    if (windows)
    {
        return {};
    }
    return { "libamd_fidelityfx_upscaler_vk.so", "amd_fidelityfx_upscaler_vk.so" };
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

    candidates.push_back({ GetSignedLoaderFileName(inputs.windows),
                           FfxLibraryOrigin::SystemSearch, true, FfxLibraryKind::SignedLoader });
    for (const char *upscalerName : GetUpscalerProviderFileNames(inputs.windows))
    {
        candidates.push_back({ upscalerName, FfxLibraryOrigin::SystemSearch, false,
                               FfxLibraryKind::UpscalerProvider });
    }
    candidates.push_back({ GetMonolithicFileName(inputs.windows),
                           FfxLibraryOrigin::SystemSearch, false, FfxLibraryKind::MonolithicProvider });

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

void FfxApiLoader::LoadCandidates(const std::vector<FfxLibraryCandidate> &candidates,
                                  bool allowSecondaryMonolithic,
                                  const FfxLibraryOpenCallbacks &callbacks)
{
    LoadedSlots slots;
    for (const FfxLibraryCandidate &candidate : candidates)
    {
        if (slots.IsSlotFilled(candidate.kind))
        {
            continue;
        }
        FfxLoadedLibrary loaded;
        if (!TryLoadCandidate(candidate, callbacks, slots.ExistingHandle(), searchLog, loaded))
        {
            continue;
        }
        slots.Store(std::move(loaded));
        if (slots.IsDone(allowSecondaryMonolithic))
        {
            break;
        }
    }

    slots.FlushTo(libraries);
    if (!libraries.empty())
    {
        libraryPath = libraries[0].path;
        isSignedLoader = libraries[0].isSignedLoader;
    }
    LogLoadedLibraries(libraries, searchLog);
}

FfxApiLoader FfxApiLoader::LoadFromCandidatesForTest(const std::vector<FfxLibraryCandidate> &candidates,
                                                     bool allowSecondaryMonolithic,
                                                     const FfxLibraryOpenCallbacks *pCallbacks)
{
    FfxApiLoader loader(EmptyTag{});
    loader.LoadCandidates(candidates, allowSecondaryMonolithic, ResolveCallbacks(pCallbacks));
    return loader;
}

std::vector<FfxProviderVersion> FfxApiLoader::QueryProviderVersions(const std::vector<FfxLoadedLibrary> &libraries,
                                                                    uint64_t createDescType,
                                                                    void *device)
{
    std::vector<FfxProviderVersion> result;
    for (const FfxLoadedLibrary &lib : libraries)
    {
        if (!lib.functions.IsComplete())
        {
            continue;
        }
        AppendLibraryVersions(lib.functions, createDescType, device, result);
    }
    return result;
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

    LoadCandidates(BuildCandidates(inputs), !inputs.windows, DefaultLibraryCallbacks());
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
