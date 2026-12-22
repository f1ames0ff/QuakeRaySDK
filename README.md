<p align="center">
  <img src="docs/media/quakeray-logo.png" alt="QuakeRay SDK" width="100%">
</p>

<h1 align="center">QuakeRay SDK</h1>

<p align="center">
  Real-time Vulkan / NVRHI path-tracing renderer SDK, C/C++ host contracts, and standalone <code>quakerayeditor</code>.
</p>

<p align="center">
  <a href="docs/README.md">Documentation</a> ·
  <a href="docs/agent-integration-guide.md">Integration Guide</a> ·
  <a href="docs/api.md">C ABI Reference</a> ·
  <a href="editor/README.md">Editor</a> ·
  <a href="AGENTS.md">AGENTS.md</a>
</p>

---

Source-level renderer package for QuakeRay. It owns the Vulkan/NVRHI ray-tracing
renderer, the public `qray.h` C ABI, and the CMake package interface used by a
host engine.

Start with [AGENTS.md](AGENTS.md) and [docs/agent-integration-guide.md](docs/agent-integration-guide.md) (**QuakeRaySDK Integration Guide for Agents**) for strict SDK vs. host boundaries and engine adapter integration rules, or [docs/README.md](docs/README.md) for the complete documentation map.

The renderer core does not include game logic, map loaders, or host-specific
assets. Bundled SDK fallback textures (`BlueNoise_LDR_RGBA_128.png` and
`WaterNormal_n.png`) ship under `Assets/textures/` and the bundled neutral HRTF
dataset ships under `Assets/audio/quakeray-neutral.mhr`, while host-specific
game textures, materials, and UI artwork stay in the host repository. The
optional `quakerayeditor` target is a standalone host around `qray::renderer`;
it includes OBJ/BSP loading, archive mounting (`.pak`/`.pk3`/`.pkz`/`.zip`),
pluggable `EditorFormatAdapter` hooks, meter conversion via `EditorSpatial`
(`qrSetSpatialConvention` + 40 units/m boundary), picking, material, light,
render, unified `Effects & VFX`, `Decorations`, and `Physics` dismemberment
cut-plane authoring with a shared 3D translate/rotate gizmo, centralized
localized inspector field metadata (`EditorFieldCatalog`), 100-step Undo/Redo,
hybrid local Vulkan + Cloud Gemini AI PBR texture generation with 3x3 seam grid,
and `EditorSceneRuntime` shared with runtime hosts.

## Features & Renderer Highlights (`0.95.0`)

- **id Tech 8-inspired Real-Time Lighting & GI (default ON)**: cascaded world-space GPU Light Grid (15-axis OBB culling + power-weighted tail reservoir), 2-pass temporal/spatial Direct ReSTIR, cascaded + streaming local Irradiance Volumes, World Radiance Cache with same-frame warmup, 3-tier Final Gather GI, stabilized non-NEE emissive GI + moving-brush/dirty-light invalidation, hybrid Hi-Z SSR/RT specular, single-pass Wronski transparency froxels, multi-window Async Compute overlap, parallel secondary NVRHI command-list recording across independent RHI passes, and hardened multithreaded host geometry/light/material upload synchronization (per-thread upload pools, 64-slot deferred light queue, isolated maintenance submissions, and lock-safe destruction); legacy cluster light-list/stats paths ship disabled by default (see [docs/idtech8-architecture.md](docs/idtech8-architecture.md)).
- **Analytic 4K Procedural Sky, Volumetric Clouds, Light Shafts & Sky Occlusion**: cached 256 px spherical atmosphere LUTs, native 4K primary/reflection-ray sun, phased moon with moon aura, starfield, tilted-ring planets, upgraded 3D cloud noise LUTs + high-altitude cirrus, cached cosmic backdrops (Milky Way, Nebula Rift, Alien Void, Deep Galaxies), isolated local volumetric light shafts (no level-wide haze unless explicit level fog is enabled), depth-bounds wall-clipped volumetric fog (`RG32F` min/max intervals, 4-tap bilateral XY accum lookup, hollow-BSP `WORLD_2` sky contract, temporal wall rejection, and near-field LightGrid soft-core clamp), depth-only sky occluder raster state, and automatic RT sky-occluder depth (`g_occluderDepth`) for particles, volumetric smoke, and screen-space distortions behind sky brushes.
- **Modern Materials, Liquids, Stains & GPU VFX**: native HDR output with AgX wide-gamut tone mapping and brightness-scaled bloom, runtime-loaded AMD FidelityFX SDK 2.4 (`FSR 4.1.2` ML upscaling on Windows and compatible native Linux providers, `FSR 3.1.6 / 3.1.4` analytical upscaling, and `Frame Generation 4.0.2 / 3.1.6` with strict VSync pacing on Windows; signed Windows add-on DLLs packaged via `tools/package_fsr_addon.py` and native Linux ML upscaler `.so` coexistence with source-built `libamd_fidelityfx_vk.so` fallback; ML Frame Generation 4.x remains disabled on native Linux), Relief POM (adaptive near-field layers, binary search, cavity micro-AO, SSDO & contact shadows), real-time SSS, gloss-modulated metalness, host-independent GPU volumetric liquid waves, thin-sheet waterfalls, lock-free coplanar water normal smoothing & hybrid half-resolution optical-Jacobian water/acid caustics, 3D froxel volumetric smoke, viewmodel-scale heat haze & weapon barrel heat glow, GPU-physics particles (liquid blood optics, medium physics with decal-floor pass-through guard, liquid splashes, rain shatter), local-space moving-brush surface stains, and dynamic-only / movable-brush projected decals.
- **Engine-Agnostic Level Effects & Sprite Effects (`level_effects.h` / `sprite_effects.h`)**: shared `qray.lights.yaml` effect authoring, multi-layer GPU emitters, Glow Orb, core whiteness, source sync, nozzle tracking, smoke simulation, and BSP group tags (see [docs/features/particles-fx-and-decals.md](docs/features/particles-fx-and-decals.md)).
- **Host-Independent Audio, Rigging, Dismemberment & Jolt Physics**:
  - `qray::audio` — OpenAL Soft HRTF (bundled `Assets/audio/quakeray-neutral.mhr`), EFX reverb, and ray-traced acoustics (`Include/qray/audio_*.h`).
  - `qray::dismember` & `qray::physics` — `.qrig`/MD5 rig loading, generic vertex-animation SSDR rig baking, capped bounded-plane mesh slicing, dependency-free `qray.dismember.yaml` preset I/O, Jolt Physics ragdolls, dismembered chunk simulation, and wall-pinning parameterized via `QR_PhysicsCore_InitEx`.
- **Standalone Editor (`quakerayeditor`) & Shared Scene Runtime (`EditorSceneRuntime`)**: unified static scene/material/DTAL/overlay pipeline shared 1:1 with runtime hosts (including soft rounded rectangular/compound area-weighted DTAL spotlights, `Cast Area Light` gating of nested DTAL toggles, normalized `detail_*` system labels, and multi-select / Group Edit parity for entity lights & `Heat Haze` / `Light Shafts`), pluggable `EditorFormatAdapter` hooks and archive mounting (`.pak`/`.pk3`/`.pkz`/`.zip`), authoring tabs for **Scene / Render** (including cosmic/cirrus/planet sky controls), **Lights / Entities** (shared 3D translate/rotate gizmo), **Materials**, **Effects & VFX**, **Decorations** (`qray.models.yaml`), and **Physics** (dismemberment cut-plane authoring & live capped mesh slicing), plus centralized localized inspector field descriptions (`EditorFieldCatalog`) and 100-step two-stack Undo/Redo (`EditorUndoHistory`).
- **Hybrid Local Vulkan + Cloud AI PBR Texture Pipeline**: 3-tab `Upscale or Generate (4x-PBRify) -> De-lighting (StableDelight) -> PBR Fusion (PBRFusion4 FP16 GGUF)` local Vulkan Compute workflow (`quakeray_ai_worker` on `ggml-vulkan`, 75% VRAM cap, pure-C++ bilateral height smoothing, deterministic per-kind folders `textures/{upscaled,delit,height_map,normal_map,gloss_map}/`), optional **Cloud (Gemini API / Nano Banana 3)** mode with an enabled-by-default **Reference** checkbox (read-only on Local GGUF, uncheck on Cloud to generate `1K`/`2K` textures from scratch) and API key storage under **System -> AI Providers**, 3x3 numpad **Seam Grid** stitching & `Bridge center from neighbors`, persistent **Style Refs** (up to 4), multi-strip Height/Gloss calibration, 4-corner Scharr normals, live `3x3 Preview`, live override refresh on Base `Apply`, and a virtualized `64x64` GPU thumbnail material picker with persistent search filter.
- **Clean-Room GPLv2+ Core**: clean-room GPLv2+ renderer core, shaders, audio, physics, and editor with standalone CMake package export and automated CPU/GPU test suites.

## Package contents

- Package version `0.95.0`; the independently versioned C ABI is
  `QR_API_VERSION 1.12.0000`.
- `Include/qray/qray.h` — public C ABI, `QR_API_VERSION 1.12.0000`.
- `Include/qray/host_contract.h` — C++20 scene/frame/update/host/sidecar
  contracts over the C ABI.
- `Include/qray/gpu_context.h` — SDK-owned shared NVRHI/Vulkan context,
  create-time requirements and render-frame host callbacks.
- `Include/qray/{level_effects,sprite_effects,effects_policy}.h` —
  engine-agnostic level/sprite GPU effects runtime & policy contracts.
- `Include/qray/{audio_acoustics,audio_device,audio_efx}.h` — optional OpenAL
  Soft HRTF, EFX, and acoustics C API.
- `Include/qray/{rig,dismember_preset,mesh_cut,rig_baker,physics}.h` — optional
  rigging, mesh slicing, YAML preset, SSDR baker, and Jolt physics C/C++ APIs.
- `Assets/textures/` — bundled fallback runtime textures
  (`BlueNoise_LDR_RGBA_128.png`, `WaterNormal_n.png`).
- `Assets/audio/quakeray-neutral.mhr` — bundled neutral HRTF dataset for
  `qray::audio`.
- `Source/` — renderer, RHI passes, lighting, shaders, and the FidelityFX API.
- `cmake/qray_rendererConfig.cmake.in` — installed package config.
- `cmake/nvrhi-max-binding-layouts.patch` — required NVRHI pin adjustment for the RT pipelines.
- `Tests/` — engine-free GPU and policy tests.
- `AGENTS.md` — mandatory rules, responsibility boundaries, and quality gates for AI agents.
- `docs/README.md` — entry point and complete reading map for every SDK document.
- `docs/agent-integration-guide.md` — Master Agent Playbook & Router across the 12 feature checklists.
- `docs/features/*.md` — 12 exhaustive Host Implementation Checklists (`BLD`, `CORE`, `MAT`, `LGT`, `SKY`, `FX`, `LIQ`, `UPS`, `AUD`, `PHYS`, `ED`, `PROF`) with copy-paste snippets and `file:line` audit templates.
- `docs/api.md` — concise catalogue of the complete public renderer API.
- `docs/host-contract.md` — adapter boundary and legacy-renderer feature mapping.
- `docs/host-driver-contract.md` — C++20 `QraySceneAsset`, frame views/updates, `IQrayHost`, and `QraySidecar` contracts.
- `docs/gpu-context.md` — device ownership, requirements, shared handles and
  frame protocol for NVRHI hosts.
- `docs/sky-and-atmosphere.md` — procedural sky, volumetric clouds, god rays and units.
- `docs/sun-and-god-rays.md` — visible sun, directional lighting and shafts.
- `docs/lights-and-sampling.md` — light records, dlights, DTAL, clusters, light grid and NEE.
- `docs/gi-and-denoiser.md` — GI, ReSTIR, radiance cache, denoiser and temporal lifecycle.
- `docs/idtech8-architecture.md` — id Tech 8 lighting pipeline, GPU bindings and host-independent defaults.
- `docs/host-feature-matrix.md` — feature-to-ABI cross-reference for new hosts.
- `docs/spatial-contract.md` — meter-valued inputs, orientation, and conversion contract.
- `docs/embedding.md` — host integration guide.
- `docs/editor-parity.md` — standalone editor feature parity checklist and verification notes.

## Requirements

- Windows with Visual Studio 2022 (Win32 surface) or Linux with Clang/GCC and
  X11/Xlib headers (`QR_USE_SURFACE_XLIB`), and CMake 3.23 or newer (the
  FidelityFX SDK source build requires 3.23; the renderer's own minimum is 3.20).
- Vulkan SDK with headers new enough for NVRHI (Vulkan 1.4.318 or newer).
- NVRHI source compatible with pin `d0c8e30d5f8d58c3b838b06aa1d8d0a912bea076`,
  with `c_MaxBindingLayouts` raised to at least 13 (the patch sets it to 16),
  or an existing compatible `nvrhi`/`nvrhi_vk` target with the same limit.
- FidelityFX SDK 2.4 headers (MIT-licensed subset) vendored under
  `Source/FidelityFX_SDK_2.4/Kits/FidelityFX` and FidelityFX SDK 1.1.4 sources
  vendored under `Source/FidelityFX_SDK_1.1.4/src`. The baseline FSR 3.1
  provider is built from source with
  `Source/FidelityFX_SDK_1.1.4/windows/build_provider.ps1` on Windows or
  `Source/FidelityFX_SDK_1.1.4/linux/build_provider.sh` on Linux and discovered
  at runtime alongside optional signed Windows AMD FSR 4.1.2 / Frame Generation
  4.0.2 DLLs (`FfxApiLoader`, packaged via `tools/package_fsr_addon.py`) or
  optional native Linux FSR 4.1.2 upscaler `.so` providers (`libamd_fidelityfx_loader_vk.so`,
  `libamd_fidelityfx_upscaler_vk.so`, or `amd_fidelityfx_upscaler_vk.so`)
  coexisting with the baseline FSR 3.1 fallback (`libamd_fidelityfx_vk.so`);
  native Linux ML Frame Generation 4.x remains disabled and no FidelityFX binary
  is linked at build time.

## Standalone build

```powershell
git -C C:/path/to/nvrhi apply C:/path/to/QuakeRaySDK/cmake/nvrhi-max-binding-layouts.patch
cmake -S . -B build -DQR_NVRHI_SOURCE_DIR=C:/path/to/nvrhi
cmake --build build --config Debug
```

NVRHI's stock `c_MaxBindingLayouts` limit is 8, while the direct and indirect
RT pipelines need 13. `cmake/nvrhi-max-binding-layouts.patch` is the
pin-matched change (it raises the limit to 16). A compatible NVRHI fork may
ship the same limit instead of using the patch. Installed packages place the
patch beside the installed SDK documentation.

NVRHI supplies the `nvrhi` and `nvrhi_vk` targets. If they are already present
in the parent build, `QR_NVRHI_SOURCE_DIR` can be omitted.

## Linux build

The provider is built from source first, then the renderer is configured
against it:

```bash
GLSLANG_VALIDATOR=/path/to/glslangValidator \
VULKAN_HEADERS_DIR=/path/to/vulkan/headers \
Source/FidelityFX_SDK_1.1.4/linux/build_provider.sh

cmake -S . -B build/linux-debug -DCMAKE_BUILD_TYPE=Debug \
    -DQR_FFX_VK_SO="$PWD/build/ffx/libamd_fidelityfx_vk.so"
cmake --build build/linux-debug --parallel
```

The host repository's `build_linux.sh` performs both steps. The provider is
loaded through the executable's `RUNPATH`; the `.so` carries the
`libamd_fidelityfx_vk.so` SONAME.

### Optional native Linux FSR 4 (ML Upscaling)

- **Zero bundled binaries & clean fallback**: `QuakeRaySDK` ships no third-party
  FSR 4 binaries and links no FidelityFX library at build time. When only the
  open-source `libamd_fidelityfx_vk.so` is present, Linux runs FSR 3.1
  normally and dynamically reports FSR 4 upscaling as unavailable. Native Linux
  ML Frame Generation 4.x remains disabled (unsupported on native Linux).
- **Runtime discovery & dual-provider coexistence**: On Linux, `FfxApiLoader`
  scans `$QRAY_FFX_DIR`, `<exe>/` and `<exe>/ffx/`, the renderer module
  directory (and its `ffx/` subdirectory), and system library paths. It can
  keep up to two providers loaded simultaneously: a preferred ML provider
  (`libamd_fidelityfx_loader_vk.so`, `libamd_fidelityfx_upscaler_vk.so`, or
  `amd_fidelityfx_upscaler_vk.so`) alongside the monolithic open-source
  `libamd_fidelityfx_vk.so` fallback, routing each context directly to its
  owning provider function table so FSR 4 and FSR 3.1 can both be selected and
  switched cleanly.
- **How native Linux FSR 4 `.so` providers work (transparency & security)**:
  AMD currently publishes official precompiled FSR 4.1.2 Vulkan shaders and
  neural network weights only inside its Windows signed DLL
  (`amd_fidelityfx_upscaler_vk.dll` from `GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`
  `v2.4.0`). Open-source native Linux provider builds such as
  [fsr4up-vk](https://github.com/auz466/fsr4up-vk) **do not use Wine or
  Proton and never execute any Windows DLL code at runtime**:
  1. **Once at build time**: the extractor script reads AMD's official Windows
     DLL purely as a data container (verifying integrity against AMD `v2.4.0`
     SHA-256 `4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7`)
     to unpack AMD's platform-independent Vulkan SPIR-V compute shaders and
     FP8/INT8 weight initializers, then embeds them with a small auditable C++
     Vulkan API dispatcher into a standard 64-bit Linux ELF shared library
     (`amd_fidelityfx_upscaler_vk.so`).
  2. **At runtime**: no Windows `.dll` is needed or opened; the `.so` dispatches
     AMD's Vulkan SPIR-V pipelines natively on Mesa RADV / `libvulkan.so.1`
     (with `SelectFfxDeviceProcAddr` / `FfxSpirvLegalize` legalizing RADV
     image declarations when required).
- **Security practice**: never download prebuilt `.so` binaries from unverified
  sources — inspect the open-source dispatcher and build `amd_fidelityfx_upscaler_vk.so`
  locally against your own official copy of `amd_fidelityfx_upscaler_vk.dll` from
  AMD's `FidelityFX-SDK` `v2.4.0` release, then place it into `ffx/` beside the
  executable (or point `QRAY_FFX_DIR` to its directory).

## Optional editor build

```powershell
cmake -S . -B build `
    -DQR_BUILD_EDITOR=ON `
    -DQR_NVRHI_SOURCE_DIR=C:/path/to/nvrhi `
    -DQR_GGML_SOURCE_DIR=C:/path/to/ggml `
    -DQR_EDITOR_SHADER_DIR=C:/path/to/shaders
cmake --build build --config Debug --target quakerayeditor quakeray_ai_worker
```

The editor target is `OFF` by default and does not change the renderer package.
Passing `-DQR_GGML_SOURCE_DIR` builds the standalone `quakeray_ai_worker` helper
used by `quakerayeditor`'s Vulkan AI PBR texture pipeline (`4x-PBRify_RPLKSRd_V3`
upscaling, `StableDelight` diffuse de-lighting, and `PBRFusion4` FP16 GGUF normal,
depth/height, and gloss synthesis with Relief POM authoring running locally on
desktop GPUs including AMD Radeon via `ggml-vulkan`), alongside optional Cloud
Gemini API (`Nano Banana 3`) generation with 3x3 seam-grid continuity tools. See
[editor/README.md](editor/README.md) for its scene path, hybrid AI workflow, and
runtime options.

## Install and consume

```powershell
cmake --install build --prefix C:/path/to/qray-sdk
```

The install tree contains:

```text
include/qray/qray.h
include/qray/host_contract.h
include/qray/gpu_context.h
include/ffx/ffx_api/...
lib/renderer.lib                 (Windows) / lib/librenderer.a (Linux)
lib/amd_fidelityfx_vk.lib        (Windows)
bin/amd_fidelityfx_vk.dll        (Windows)
lib/libamd_fidelityfx_vk.so      (Linux, when present)
lib/cmake/qray_renderer/qray_rendererConfig.cmake
share/doc/quakeray/...           (AGENTS.md, docs/*.md, NVRHI patch)
```

The imported target carries `QR_STATIC` plus `QR_USE_SURFACE_WIN32` and
`NOMINMAX` on Windows, or `QR_USE_SURFACE_XLIB` on Linux, so a host includes
the C ABI normally without redefining those switches:

```cmake
find_package(Vulkan REQUIRED)
add_subdirectory(path/to/nvrhi)
find_package(qray_renderer CONFIG REQUIRED)
target_link_libraries(my_host PRIVATE qray::renderer)
```

The package config checks for `nvrhi` and `nvrhi_vk`, resolves the installed
Windows `qray::ffx` target, and exposes `qray::renderer`.

## Spatial contract

The renderer maps meter-valued host data into a right-handed, `+Z`-up internal
space at a 1:1 scale. The host declares only its axes
and handedness with `qrSetSpatialConvention`; all reserved fields must be
zero, and there is no configurable unit scale. Omitting the call selects
identity axes and still requires meter-valued inputs. Right-handed and
left-handed signed axis permutations are supported. QuakeRay's host adapter
converts native Quake units to meters before spatial SDK calls;
`SWAPCHAIN` uploads remain pixel-based. `qrSetSmokeWindDirection` supplies
smoke wind in host scene space, and a cluster upload that omits both PVS tables
is treated as all-visible. The world-depth target is `R32_SFLOAT`;
`rayLength` is bounded by the 250,000 m safety ceiling.
The full field-by-field conversion rules and the second-host checklist are in
[docs/spatial-contract.md](docs/spatial-contract.md).

## Frame readback

The public API exposes asynchronous readback of the final LDR image:

```c
qrGetFrameReadbackRequirements(...);
qrRequestFrameReadback(...);
qrGetFrameReadbackStatus(...);
```

The first call returns the current width, height, row pitch and buffer size for
`RGBA8_UNORM` or `BGRA8_UNORM`. A request is made during a frame, before
`qrDrawFrame`; the SDK copies the final composited image, including UI, into a
staging texture and completes it after the corresponding frame slot has been
submitted. The host owns `pDst` and must keep it alive until the status reports
done.

The path does not call `vkDeviceWaitIdle`. Requests use the frame-slot ring, so
the host should poll `qrGetFrameReadbackStatus`; a slot is busy while its
previous request is queued or pending. `includeUi = QR_FALSE` and
`QR_FRAME_READBACK_FORMAT_RGBA16F` are not supported in this revision and return
`QR_FEATURE_UNAVAILABLE`.

## Scope

The SDK is a source-level package supporting Windows (Win32) and Linux
(X11/Xlib via `QR_USE_SURFACE_XLIB`). It owns the Vulkan/NVRHI device,
swapchain, GPU resources, and acceleration structures; a host supplies scene
uploads through the `Qr*` C ABI in `qray.h` (or the C++20 `host_contract.h`
layer) and may share the SDK-owned Vulkan/NVRHI device and frame callbacks
through `Include/qray/gpu_context.h` (see [docs/gpu-context.md](docs/gpu-context.md)).
Host-owned external `VkDevice` injection and native Wayland surfaces are not
part of the current package.

`rayLength` is expressed in meters up to 250,000 m; the shader sky sentinel
follows `2 * rayLength`,
and the world-depth target is `R32_SFLOAT`. Right-handed and left-handed signed axis permutations with
arbitrary instance rotations and non-uniform scale are supported. Only a
world whose declared up axis is not an axis permutation has to be rotated by
the host before upload; the spatial contract is in
[docs/spatial-contract.md](docs/spatial-contract.md).
