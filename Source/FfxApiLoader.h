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

#include "FfxProviderSelection.h"

#include <ffx_api.h>

#include <string>
#include <vector>

namespace qray
{
namespace FidelityFX
{

// The five entry points of the AMD FSR API. The renderer never links an FFX library: the table is
// filled at run time from whichever library FfxApiLoader finds, so the engine starts (and falls
// back to its own TAAU) when no FFX binary is installed next to it.
struct FfxApiFunctions
{
    PfnFfxCreateContext  createContext = nullptr;
    PfnFfxDestroyContext destroyContext = nullptr;
    PfnFfxConfigure      configure = nullptr;
    PfnFfxQuery          query = nullptr;
    PfnFfxDispatch       dispatch = nullptr;

    bool IsComplete() const
    {
        return createContext != nullptr && destroyContext != nullptr && configure != nullptr &&
               query != nullptr && dispatch != nullptr;
    }
};

// Where a library candidate came from, in priority order. Exposed for the loader tests.
enum class FfxLibraryOrigin
{
    EnvironmentOverride,  // $QRAY_FFX_DIR
    ExecutableDirectory,  // <exe dir>/ and <exe dir>/ffx/
    ModuleDirectory,      // the directory of the binary that contains the renderer (dlopen hosts)
    SystemSearch,         // bare file name: rpath / LD_LIBRARY_PATH / PATH
};

enum class FfxLibraryKind
{
    SignedLoader,       // amd_fidelityfx_loader_vk.{dll,so}
    UpscalerProvider,   // Linux standalone ML upscaler: libamd_fidelityfx_upscaler_vk.so / amd_fidelityfx_upscaler_vk.so
    MonolithicProvider, // Source-built open-source provider: amd_fidelityfx_vk.dll / libamd_fidelityfx_vk.so
};

struct FfxLibraryCandidate
{
    std::string      path;
    FfxLibraryOrigin origin = FfxLibraryOrigin::SystemSearch;
    bool             isSignedLoader = false;  // amd_fidelityfx_loader_vk (AMD FSR SDK 2.x add-on pack)
    FfxLibraryKind   kind = FfxLibraryKind::MonolithicProvider;
};

struct FfxLoadedLibrary
{
    FfxApiFunctions functions;
    std::string     path;
    bool            isSignedLoader = false;
    FfxLibraryKind  kind = FfxLibraryKind::MonolithicProvider;
    void           *handle = nullptr;
};

struct FfxLibraryOpenCallbacks
{
    bool (*fileExists)(const std::string &path, void *user) = nullptr;
    void *(*openLibrary)(const std::string &path, std::string &error, void *user) = nullptr;
    bool (*resolveFunctions)(void *handle, FfxApiFunctions &out, void *user) = nullptr;
    void (*closeLibrary)(void *handle, void *user) = nullptr;
    void *user = nullptr;
};

struct FfxLibrarySearchInputs
{
    std::string environmentDirectory;  // value of QRAY_FFX_DIR, may be empty
    std::string executableDirectory;   // may be empty
    std::string moduleDirectory;       // may be empty
    bool        windows = false;
};

class FfxApiLoader
{
public:
    // The process-wide loader. The first call searches and loads; later calls return the same
    // object. The library stays loaded for the lifetime of the process: FFX frame generation runs
    // worker threads inside it, so unloading would be unsafe.
    static const FfxApiLoader &Instance();

    // nullptr when no FFX library was found (the renderer then keeps its TAAU and native swapchain).
    const FfxApiFunctions *Get() const
    {
        return !libraries.empty() && libraries[0].functions.IsComplete() ? &libraries[0].functions : nullptr;
    }

    // Secondary fallback library loaded alongside a primary signed loader / ML upscaler on Linux
    // (e.g. source-built libamd_fidelityfx_vk.so providing FSR 3.1 when the ML upscaler .so does not).
    const FfxApiFunctions *GetSecondary() const
    {
        return libraries.size() > 1 && libraries[1].functions.IsComplete() ? &libraries[1].functions : nullptr;
    }

    const std::vector<FfxLoadedLibrary> &GetLibraries() const { return libraries; }

    const std::string &GetLibraryPath() const { return libraryPath; }
    bool IsSignedLoader() const { return isSignedLoader; }

    // A human-readable account of the search, one line per candidate (for the renderer log).
    const std::vector<std::string> &GetSearchLog() const { return searchLog; }

    // The ordered candidate list for the given inputs. Pure; unit-tested.
    static std::vector<FfxLibraryCandidate> BuildCandidates(const FfxLibrarySearchInputs &inputs);

    static const char *GetSignedLoaderFileName(bool windows);
    static const char *GetMonolithicFileName(bool windows);
    static std::vector<const char *> GetUpscalerProviderFileNames(bool windows);

    // Enumerates providers across all loaded libraries, tagging each entry with its owning API table.
    static std::vector<FfxProviderVersion> QueryProviderVersions(const std::vector<FfxLoadedLibrary> &libraries,
                                                                 uint64_t createDescType,
                                                                 void *device);

    // Deterministic loader entry point for unit tests.
    static FfxApiLoader LoadFromCandidatesForTest(const std::vector<FfxLibraryCandidate> &candidates,
                                                  bool allowSecondaryMonolithic,
                                                  const FfxLibraryOpenCallbacks *pCallbacks = nullptr);

private:
    struct EmptyTag {};
    FfxApiLoader();
    explicit FfxApiLoader(EmptyTag) {}

    void LoadCandidates(const std::vector<FfxLibraryCandidate> &candidates,
                        bool allowSecondaryMonolithic,
                        const FfxLibraryOpenCallbacks &callbacks);

    std::vector<FfxLoadedLibrary> libraries;
    std::string                   libraryPath;
    bool                          isSignedLoader = false;
    std::vector<std::string>      searchLog;
};

}
}
