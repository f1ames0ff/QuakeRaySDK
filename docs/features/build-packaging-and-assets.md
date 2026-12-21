# Feature Checklist: Build, CMake Options, Platform Defines & Runtime Asset Packaging

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **Build Files:** `CMakeLists.txt`, `editor/CMakeLists.txt`, `cmake/nvrhi-max-binding-layouts.patch` | **SDK Scope:** All targets (`qray::renderer`, `qray::profiler_overlay`, `qray::audio`, `qray::dismember`, `qray::physics`, `quakerayeditor`, `quakeray_ai_worker`, `qrig_baker`) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Reproducible C++20 CMake integration, NVRHI binding-layout patching, companion library target selection, platform surface/linkage defines, `dlopen`/shared-module packaging, and complete runtime asset staging next to host and editor executables.
- **Applies to:** Every host repository integrating `QuakeRaySDK` (as a Git submodule, source sidecar, or installed CMake package).
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI / C++20 scene host):** Requires `BLD-01`..`BLD-06` (`BLD-07` is `N/A`; `BLD-08` applies if `qray::physics` / `qray::dismember` is enabled).
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** Requires `BLD-01`..`BLD-07` (and `BLD-08` when Jolt physics/dismemberment is enabled), compiling the exact same 12 UI-free `editor/*.cpp` files + host adapter sources into both `quakerayeditor` and the runtime renderer target.

## 2. Lifecycle & Exact Call Order

```text
[1. Submodule & Third-Party Preparation]
  Checkout QuakeRaySDK submodule on latest main (ensure docs/features/ and Include/qray/*.h exist)
  -> Apply cmake/nvrhi-max-binding-layouts.patch to third_party/nvrhi (raises c_MaxBindingLayouts 8 -> 16!)
  -> Re-verify NVRHI patch after EVERY git submodule update!

[2. Host CMake Configuration (BEFORE add_subdirectory(QuakeRaySDK))]
  enable_language(CXX) + C++20 (gate C89/C99-only warning flags behind $<$<COMPILE_LANGUAGE:C>:...>)
  -> Override Vulkan_INCLUDE_DIR (>= 1.4.318) -> find_package(Vulkan REQUIRED)
  -> Temporarily disable CMAKE_INTERPROCEDURAL_OPTIMIZATION (OFF)
  -> add_subdirectory(nvrhi) with NVRHI_WITH_VULKAN=ON, DX11=OFF, DX12=OFF, SHARED=OFF
  -> Set QR_BUILD_* and QR_EDITOR_ADAPTER_* cache variables
  -> add_subdirectory(QuakeRaySDK)
  -> Restore CMAKE_INTERPROCEDURAL_OPTIMIZATION

[3. Target Linkage]
  Link qray::renderer (+ qray::profiler_overlay, qray::audio, qray::dismember, qray::physics as enabled)
  -> If Mode B: compile all 12 UI-free editor/*.cpp + host adapter + include Source/Stb & editor/

[4. Post-Build & Release Asset Staging (Beside Executables)]
  Stage shaders/*.spv + textures/BlueNoise_LDR_RGBA_128.png + textures/WaterNormal_n.png
  -> Stage fonts/Roboto-Regular.ttf (for profiler overlay & editor)
  -> Stage hrtf/quakeray-neutral.mhr (when QR_BUILD_AUDIO=ON)
  -> Stage amd_fidelityfx_vk.dll / libamd_fidelityfx_vk.so (+ optional FSR 4 add-on in <exe>/ffx/)
  -> Stage quakerayeditor + editor_scene.obj + quakeray_ai_worker (when QR_BUILD_EDITOR=ON)
  -> Stage *.qrig + qray.dismember.yaml (when QR_BUILD_DISMEMBER / QR_BUILD_PHYSICS=ON)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (CMake Options, Targets & Defines) | SDK Outputs (Artifacts & Exported Targets) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `BLD-01` | NVRHI Binding Patch & Embedded CMake Ordering | Apply `cmake/nvrhi-max-binding-layouts.patch` (`c_MaxBindingLayouts = 16`); `find_package(Vulkan REQUIRED)` (`>= 1.4.318`); `add_subdirectory(nvrhi)` **before** `add_subdirectory(QuakeRaySDK)` | `qray::renderer`, `qray::profiler_overlay` | When embedded (`QR_RENDERER_STANDALONE == OFF`), `QuakeRaySDK` does **not** add `Vulkan` or `nvrhi` itself — host MUST add both first with `CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF`. Unpatched NVRHI (`c_MaxBindingLayouts = 8`) compiles out the primary RT pass via `if constexpr` and fails at runtime with `frame skeleton is unavailable`! | `Required` | Clean configure + build succeeds from scratch and `NvrhiFrameSkeleton` initializes at startup without missing-layout errors. |
| `BLD-02` | SDK CMake Options & Companion Targets | `QR_BUILD_AUDIO`, `QR_BUILD_DISMEMBER`, `QR_BUILD_PHYSICS`, `QR_BUILD_EDITOR`, `QR_BUILD_TESTS`, `QR_NVRHI_SOURCE_DIR`, `QR_JOLT_SOURCE_DIR`, `QR_GGML_SOURCE_DIR`, `QR_FFX_VK_SO` / `QR_FFX_VK_RUNTIME_DLL`, `QR_WITH_NVIDIA_DLSS` | `qray::renderer`, `qray::profiler_overlay`, `qray::audio` (`qray::qray_audio` in installed exports), `qray::dismember`, `qray::physics`, `quakerayeditor`, `quakeray_ai_worker`, `qrig_baker` | Keep `QR_BUILD_DISMEMBER=ON` whenever `QR_BUILD_EDITOR=ON` (`quakerayeditor` links `qray::dismember`); supply `QR_JOLT_SOURCE_DIR` (or `Jolt::Jolt`) when `QR_BUILD_PHYSICS=ON`; supply `OpenAL::OpenAL` when `QR_BUILD_AUDIO=ON`. | `Required` | All enabled companion libraries build and link cleanly without missing-target or unresolved-symbol errors. |
| `BLD-03` | Static Linkage (`QR_STATIC`), Surface Macros & C/C++20 Hygiene | `QR_STATIC`, `QR_USE_SURFACE_WIN32` (Windows) or `QR_USE_SURFACE_XLIB` (Linux/X11), `cxx_std_20`, `$<$<COMPILE_LANGUAGE:C>:...>` | Clean Win32/POSIX linkage without `__declspec(dllimport)` `LNK2019` or X11 macro collisions | `qray::renderer` propagates `QR_STATIC` and `QR_USE_SURFACE_*` via `INTERFACE`; non-CMake sidecar hosts MUST define `QR_STATIC` manually on Windows or `QRAPI` defaults to `dllimport`! Isolate `<X11/Xlib.h>` (`Window`, `Status`, `None`, `Bool`) and `#undef min`/`max`/`random` after C headers in C++20 TUs. For `dlopen` `.so` modules, set `CMAKE_POSITION_INDEPENDENT_CODE ON`, `BUILD_RPATH "$ORIGIN"`, and resolve asset paths via `dladdr()` / `GetModuleFileNameW` (never `getcwd()`). | `Required` | Zero `LNK2019` / undefined-symbol errors on Windows and Linux; `.so`/`.dll` loads cleanly regardless of current working directory. |
| `BLD-04` | Mandatory Core Renderer Runtime Assets | Deploy compiled `shaders/*.spv`, `Assets/textures/BlueNoise_LDR_RGBA_128.png` (`128x128x64` `R8G8B8A8_UNORM`), and `Assets/textures/WaterNormal_n.png` | `pShaderFolderPath` (with trailing `/`), `pBlueNoiseFilePath`, `pWaterNormalTexturePath` succeed in `qrCreateInstance` | Missing `.spv` shaders, missing trailing `/` on `pShaderFolderPath`, wrong-format blue noise (`QR_ERROR_CANT_FIND_BLUE_NOISE`), or missing water normal (`QR_ERROR_CANT_FIND_WATER_TEXTURES`) aborts `qrCreateInstance` immediately. After any HLSL edit, verify deployed `.spv` files match `Build/*.spv` byte-for-byte. | `Required` | `qrCreateInstance` returns `QR_SUCCESS` from a clean build output folder without relying on developer source paths. |
| `BLD-05` | Font & Spatial Audio HRTF Asset Deployment | Deploy `editor/assets/Roboto-Regular.ttf` (or host TTF) to `<exe>/fonts/Roboto-Regular.ttf`; deploy `Assets/audio/quakeray-neutral.mhr` to `<exe>/hrtf/quakeray-neutral.mhr` | Crisp `qray::profiler_overlay` / `quakerayeditor` typography; active 128-tap neutral HRTF | Without `quakeray-neutral.mhr` staged under `<exe>/hrtf/` before `alcOpenDevice`, OpenAL Soft silently misses the neutral HRTF dataset (`AUD-01`). | `Required` | Performance overlay text renders crisply at all DPIs and audio startup log confirms `quakeray-neutral` HRTF is active. |
| `BLD-06` | Zero-Link FidelityFX & FSR 4 Add-On Staging | Stage `amd_fidelityfx_vk.dll` (Windows) / `libamd_fidelityfx_vk.so` (Linux) + optional signed FSR 4 / FG providers (`tools/package_fsr_addon.py`) in `<exe>/`, `<exe>/ffx/`, or `$QRAY_FFX_DIR` | Dynamic runtime discovery by `FfxApiLoader` (`qrIsRenderUpscaleTechniqueAvailable`, `qrIsFrameGenerationAvailable`) | NEVER add `libamd_fidelityfx_vk.so` as a hard `DT_NEEDED` link dependency (breaks launch if missing); stage FFX `.dll`/`.so` next to the binary or `<exe>/ffx/` on **both** Windows and Linux. | `Required` | App starts cleanly even without `ffx/`, and detects FSR 3 / FSR 4 providers automatically when staged. |
| `BLD-07` | Shared Editor (`Mode B`), Adapter & Isolated AI Worker Staging | `QR_BUILD_EDITOR=ON`, `QR_EDITOR_ADAPTER_SOURCES`, `QR_EDITOR_ADAPTER_INCLUDE_DIRS`, `QR_EDITOR_SHADER_DIR`, `QR_EDITOR_TEXTURE_DIR`, `QR_EDITOR_BLUE_NOISE_FILE`, `QR_EDITOR_WATER_NORMAL_FILE`, optional `QR_GGML_SOURCE_DIR` | `quakerayeditor`, `editor_scene.obj`, `quakeray_ai_worker` | Compile all 12 UI-free `editor/*.cpp` files + host adapter into `renderer_qray` (with `editor/` and `Source/Stb` include dirs); stage `quakeray_ai_worker` in the **same directory** as `quakerayeditor` so AI PBR generation never fails with `Expected QuakeRay AI Worker next to QuakeRay Editor`. | `Conditional` | `quakerayeditor` launches, opens game levels/archives, previews models (`editor_scene.obj`), and spawns `quakeray_ai_worker` cleanly. |
| `BLD-08` | Rig Baker (`qrig_baker`), `.qrig` & Dismemberment YAML Staging | Build/run `qrig_baker` (or `QR_RigBaker_Bake`) for vertex-morph models; package `*.qrig` + base `qray.dismember.yaml` in native engine archive/data dir (`.pk3`, `.pkz`, `.pak`, loose mod dir) | Runtime `QR_Rig_Deserialize` & `QR_DismemberPresets_LoadYamlBuffer` | Package assets in the host engine's **native** archive format (id Tech 3 ignores `.pkz`, use `.pk3`; Quake 1/2 use `.pak`/`.pkz`/`.kpf`). | `Conditional` | Game loads all shipped `.qrig` rigs and `qray.dismember.yaml` presets from clean packaged install media. |

## 4. Copy-Paste Minimal Wiring Snippets

### Complete Embedded Host `CMakeLists.txt` Recipe (Runtime + Shared Editor + Companion Targets)

```cmake
enable_language(CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)

# 1. Ensure Vulkan headers >= 1.4.318 BEFORE NVRHI and QuakeRaySDK
if(DEFINED VULKAN_HEADERS_DIR)
    set(Vulkan_INCLUDE_DIR "${VULKAN_HEADERS_DIR}/include" CACHE PATH "" FORCE)
endif()
find_package(Vulkan REQUIRED)

# 2. Add patched NVRHI first (mandatory when QR_RENDERER_STANDALONE == OFF)
set(_qray_saved_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION}")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)

set(NVRHI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(NVRHI_INSTALL OFF CACHE BOOL "" FORCE)
set(NVRHI_WITH_VULKAN ON CACHE BOOL "" FORCE)
set(NVRHI_WITH_DX11 OFF CACHE BOOL "" FORCE)
set(NVRHI_WITH_DX12 OFF CACHE BOOL "" FORCE)
set(NVRHI_FETCH_VULKAN_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory("${NVRHI_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/nvrhi")

# 3. Configure QuakeRaySDK options BEFORE add_subdirectory
set(QR_BUILD_AUDIO ON CACHE BOOL "" FORCE)
set(QR_BUILD_DISMEMBER ON CACHE BOOL "" FORCE) # Must be ON if QR_BUILD_EDITOR=ON
set(QR_BUILD_PHYSICS ON CACHE BOOL "" FORCE)
set(QR_JOLT_SOURCE_DIR "${JOLT_DIR}" CACHE PATH "" FORCE)
set(QR_BUILD_EDITOR ON CACHE BOOL "" FORCE)
set(QR_GGML_SOURCE_DIR "${GGML_DIR}" CACHE PATH "" FORCE) # Optional: builds quakeray_ai_worker
set(QR_EDITOR_ADAPTER_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/qray/MyGameEditorAdapter.cpp"
    CACHE STRING "" FORCE)
set(QR_EDITOR_ADAPTER_INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/qray"
    CACHE STRING "" FORCE)
add_subdirectory("${QUAKERAY_SDK_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quakeraysdk")

set(CMAKE_INTERPROCEDURAL_OPTIMIZATION "${_qray_saved_ipo}")

# 4. Shared 12 UI-free editor runtime modules (Mode B only)
set(QRAY_SHARED_EDITOR_RUNTIME_SOURCES
    "${QUAKERAY_SDK_DIR}/editor/Assets.cpp"
    "${QUAKERAY_SDK_DIR}/editor/Scene.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSession.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorMaterial.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSettings.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSpatial.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorLightSelection.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorOverlayPipeline.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorDtalPipeline.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSceneRuntime.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorDecorations.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorParticles.cpp")

target_sources(my_game_renderer PRIVATE ${QR_EDITOR_ADAPTER_SOURCES} ${QRAY_SHARED_EDITOR_RUNTIME_SOURCES})
target_compile_features(my_game_renderer PRIVATE cxx_std_20)
target_include_directories(my_game_renderer PRIVATE "${QUAKERAY_SDK_DIR}/editor" "${QUAKERAY_SDK_DIR}/Source/Stb")
target_link_libraries(my_game_renderer PRIVATE
    qray::renderer qray::profiler_overlay qray::audio qray::dismember qray::physics Threads::Threads)
```

### Runtime Asset Deployment Map (Relative to `<exe_dir>/`)

```text
<exe_dir>/
  my_game[.exe]
  quakerayeditor[.exe]                    # Mode B standalone editor
  quakeray_ai_worker[.exe]                # MUST sit next to quakerayeditor when AI worker is built
  editor_scene.obj                        # Preview sphere/mesh for Material Editor tab
  amd_fidelityfx_vk.dll / libamd_fidelityfx_vk.so
  ffx/                                    # Optional signed FSR 4 / FrameGen 4 add-on binaries
  shaders/*.spv                           # Compiled SPIR-V shaders (pShaderFolderPath = "<exe_dir>/shaders/")
  textures/BlueNoise_LDR_RGBA_128.png     # pBlueNoiseFilePath
  textures/WaterNormal_n.png              # pWaterNormalTexturePath
  fonts/Roboto-Regular.ttf                # Shared ImGui profiler overlay & editor typography
  hrtf/quakeray-neutral.mhr               # Neutral 128-tap OpenAL Soft HRTF (QR_BUILD_AUDIO=ON)
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Building `third_party/nvrhi` without `cmake/nvrhi-max-binding-layouts.patch` (`c_MaxBindingLayouts` MUST be `>= 16`, never stock `8`).
- **FORBIDDEN:** Calling `add_subdirectory(QuakeRaySDK)` before `find_package(Vulkan REQUIRED)` and `add_subdirectory(nvrhi)` in an embedded host build (`QR_RENDERER_STANDALONE == OFF`).
- **FORBIDDEN:** Omitting `QR_STATIC` in custom non-CMake Windows builds (causes `dllimport` link errors on every `qr*` C ABI call).
- **FORBIDDEN:** Linking `libamd_fidelityfx_vk.so` / `amd_fidelityfx_vk.dll` at link time instead of runtime `FfxApiLoader` staging.
- **FORBIDDEN:** Resolving `shaders/`, `textures/`, or `hrtf/` relative to the process current working directory (`./shaders/`) instead of the executable/module directory (`dladdr` / `GetModuleFileNameW` / `SDL_GetBasePath`).
- **CMake `install()` invariant:** Installed SDK trees (`cmake --install`) must export `Include/qray/effects_policy.h` alongside all `Include/qray/*.h` headers and `docs/features/*.md` under `${CMAKE_INSTALL_DOCDIR}`.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `CMakeLists.txt`, `renderer/CMakeLists.txt`, and `renderer/editor/CMakeLists.txt` for NVRHI patching, `.spv`/BlueNoise/WaterNormal/HRTF/font/FFX staging, `quakeray_ai_worker` co-deployment, and `qray::profiler_overlay` ImGui compilation.
- **Cross-engine adaptations:**
  - **Non-CMake hosts (Meson in Quake II, Waf in GoldSrc, Autotools/Make):** Build `nvrhi` + `QuakeRaySDK` (+ the 12 UI-free `editor/*.cpp` files in Mode B) as a CMake static-library sidecar with `-DQR_STATIC=1` and link the resulting `.a`/`.lib` archives into the host build.
  - **Dual-ABI id Tech 3 forks (RtCW / Jedi Knight):** Build **two** separate renderer shared libraries (SP and MP) because `refimport_t` / `refexport_t` structs are binary-incompatible between SP and MP executables.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` requires exact `file:line` build/deployment evidence):
- **`PASS`**: All CMake/build targets, defines, patches, and post-build runtime asset copies are wired and verified from a clean build directory.
- **`PARTIAL`**: Core build works, but one or more companion assets (`quakeray-neutral.mhr`, `quakeray_ai_worker`, `ffx/`, `Roboto-Regular.ttf`) or CWD-independent path lookups are missing.
- **`STUB`**: Hardcoded developer machine paths or manual file copies required after every build.
- **`MISSING`**: Build/deployment rule is absent.
- **`N/A`**: Explicitly inapplicable (`BLD-07` for pure Mode A hosts; `BLD-08` when physics/dismemberment is disabled).

```markdown
| ID | Status | Host Files / Build Rules (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `BLD-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-03` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `BLD-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `BLD-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
